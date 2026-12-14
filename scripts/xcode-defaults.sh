#!/bin/sh
# platform: host-agnostic -- POSIX sh and awk; reads committed goldens only, runs no Xcode
# usage: scripts/xcode-defaults.sh FIXTURES_DIR > src/xcode/defaults_27.h
#        Prints, as C data, Xcode's defaults table for the Xcode TOOLS names (its major version the table's era),
#        read off settings-empty's -showBuildSettings golden, the settings of a target that sets nothing but
#        PRODUCT_NAME. Run once when the goldens are regenerated, and the output committed; the build never runs
#        it, and tests/xcode/defaults_test.sh fails if the committed file is not what it prints. A fixture
#        FIXTURES_DIR/PENDING lists is left out, as no comparison test reads its goldens yet.
#        Each line of the golden is a default, but for the names left out below, each with its reason; a line
#        printed empty is a known-empty row, so a reference to its name is legitimately empty. Its value is the golden's with the capture's own paths and names turned back into the
#        references they came from: an occurrence of a built-in's value (the longest first, at the start of the
#        value or after a space or quote, and ending at the end, a / , a space or a quote) becomes $(BUILT_IN);
#        then a word (not next to a letter or digit) equal to the value of PRODUCT_NAME, CONFIGURATION,
#        PROJECT_NAME or CURRENT_ARCH becomes its reference, the first of them that matches. A value given in
#        `formula` below is taken instead, and must expand, over the golden's own values, to the golden's. Any
#        value left holding a capture path token, or a $, fails the run, as does a name CATALOG.txt lacks, or one
#        out of bytewise order.
#        Beside the table it prints, for each product type some settings golden has (its PRODUCT_TYPE, which must
#        be its target's productType), the names drydock refuses a reference to for that type, and kChain.
#        The evidence is per golden, a target and configuration: the names assigned at the levels it resolves, its
#        target's and the project's configuration of that name in project.pbxproj and the .xcconfig files their
#        baseConfigurationReference names (by file name, in the fixture), with their #includes, a [condition]
#        counting as assigned. For a name CATALOG.txt holds (Xcode 27 knows it) with no table row, no built-in of
#        settings.c and no rule of its, a golden of type P shows Xcode's default for P
#          - when no level assigns the name: VALUED if the golden prints it with a value, EMPTY if not
#            (-showBuildSettings prints no empty setting but BUILD_STYLE and PRODUCT_SETTINGS_PATH);
#          - when each level assigning it, unconditionally (an .xcconfig's last assignment), does so through
#            $(inherited), so that it reaches the default: the levels' values composed, each $(inherited) the one below, the lowest the default taken as
#            empty, is EMPTY if it equals what the golden prints and VALUED if not; a composition left holding
#            another reference is no evidence (colorpicker-3.2.9's LD_RUNPATH_SEARCH_PATHS is EMPTY for a
#            framework, settings-inherited-bottom's OTHER_CFLAGS for a static library);
#          - otherwise nothing.
#        A name is refused for P when some golden of P shows it VALUED ("set": the product type, the host, the
#        project or another setting gives it, as an application's CONTENTS_FOLDER_PATH, or OTHER_CPLUSPLUSFLAGS from
#        OTHER_CFLAGS), or when none shows it EMPTY ("unseen": no golden of P shows its default, as an
#        application's LD_RUNPATH_SEARCH_PATHS, which iTerm2 assigns outright); EMPTY in every golden of P that
#        shows it, it is empty for P: as the goldens saw it, so one Xcode derives from a setting no golden of P
#        assigns (an application's OTHER_CPLUSPLUSFLAGS, from OTHER_CFLAGS) is empty whatever that is. A table value referring to a name refused for a static library, the table's
#        own type, fails the run. A product type no golden has is refused by settings.c. A name CATALOG.txt
#        lacks is a user-defined one, empty unless set, as in Xcode (settings-levels prints LEVEL_NONE_SEEN =
#        [$(LEVEL_NONE)] as []). kChain: Xcode's directory chain as drydock flattens it, every name some computed setting (a
#        default, or a built-in as settings.c's builtins() writes it, read from there) holds the value of without
#        referring to it, even through others: a path whose value begins another's at a path boundary
#        (BUILD_DIR's @BUILD@ in CONFIGURATION_BUILD_DIR's @BUILD@/Release), or a word left verbatim in another's
#        formula that refers to others (CURRENT_VARIANT's normal in $(TARGET_TEMP_DIR)/Objects-normal); a level setting one is refused,
#        since what drydock derives from it would not follow. The options' SYMROOT, OBJROOT, SDKROOT and
#        DEVELOPER_DIR stand above every level, so are not in it. EFFECTIVE_PLATFORM_NAME and TARGET_BUILD_SUBPATH
#        are in it by name: Xcode's CONFIGURATION_BUILD_DIR is $(BUILD_DIR)/$(CONFIGURATION)$(EFFECTIVE_PLATFORM_NAME)
#        and its TARGET_BUILD_DIR $(CONFIGURATION_BUILD_DIR)$(TARGET_BUILD_SUBPATH), but both print empty or not at
#        all on macOS, so no value shows them. settings.c's built-in formulas must all be read, or the chain would
#        silently shrink: the run fails unless it reads exactly those of SRCROOT, SOURCE_ROOT, TARGETNAME, ARCHS,
#        SDK_DIR, CONFIGURATION_BUILD_DIR, BUILT_PRODUCTS_DIR, TARGET_BUILD_DIR, PROJECT_TEMP_DIR, TARGET_TEMP_DIR,
#        DERIVED_FILE_DIR and DERIVED_FILES_DIR.
#        Typed: for the names listed in `tl0` below, a golden of P that no level assigns the name in gives P's
#        default, the golden's value turned back as the table's are (for a search path with a rule, the value
#        below the rule's $(BUILT_PRODUCTS_DIR)); every golden of P must agree, or the name stays refused for P.
#        kTyped27_P lists those that differ from the table's value, or that have none and are not empty.
#        Exit 1 on any failure, naming it; 2 on a usage error.
set -eu
[ $# -eq 1 ] || { echo "usage: xcode-defaults.sh FIXTURES_DIR" >&2; exit 2; }
FX=$1
G=$FX/settings-empty/golden.settings.Lib.Release.txt
[ -f "$G" ] && [ -f "$FX/TOOLS" ] && [ -f "$FX/CATALOG.txt" ] || { echo "xcode-defaults: $FX lacks settings-empty's golden, TOOLS or CATALOG.txt" >&2; exit 1; }
SETTINGS_C=$(cd "$(dirname "$0")/.." && pwd)/src/xcode/settings.c
[ -f "$SETTINGS_C" ] || { echo "xcode-defaults: no $SETTINGS_C" >&2; exit 1; }
LC_ALL=C; export LC_ALL
# Every settings golden, and its fixture's .xcconfig files, in bytewise order: "G|X FIXTURE PATH".
SEEN=$(for g in "$FX"/*/golden.settings.*.txt; do
  d=${g%/*}; f=${d##*/}
  ! grep -qxF -e "$f" "$FX/PENDING" 2>/dev/null || continue
  echo "G $f $g"
  find "$d" -name '*.xcconfig' -type f | sed "s|^|X $f |"
done | sort -u)
[ -n "$SEEN" ] || { echo "xcode-defaults: no settings goldens in $FX" >&2; exit 1; }
export SEEN
awk -v settings_c="$SETTINGS_C" -v tools="$FX/TOOLS" -v catalog="$FX/CATALOG.txt" -v golden="settings-empty/golden.settings.Lib.Release.txt" '
function die(m) { print "xcode-defaults: " m > "/dev/stderr"; failed = 1; exit 1 }
function alnum(c) { return c ~ /[A-Za-z0-9]/ }
# Left out: not one of Xcode 27 defaults a target inherits whatever it is, or given by a rule of its own.
function leave_out(k, v) {
  # The capture host, not Xcode: its account, home, caches, PATH and machine.
  if (k ~ /^(ALTERNATE_GROUP|ALTERNATE_OWNER|GID|GROUP|HOME|INSTALL_GROUP|INSTALL_OWNER|UID|USER|USER_APPS_DIR|USER_LIBRARY_DIR|VERSION_INFO_BUILDER|PATH|HOST_ARCH|NATIVE_ARCH|NATIVE_ARCH_32_BIT|NATIVE_ARCH_64_BIT|NATIVE_ARCH_ACTUAL|MAC_OS_X_PRODUCT_BUILD_VERSION|MAC_OS_X_VERSION_ACTUAL|MAC_OS_X_VERSION_MAJOR|MAC_OS_X_VERSION_MINOR|PROJECT_GUID)$/) return "host"
  if (v ~ /@USERCACHE@|@USERTEMP@|@USERHOME@/) return "host"
  # The product type: iTerm2s application and tool, and ColorPickers framework, print other values where no
  # level sets them (iterm2-3.2.9/golden.settings.iTerm2.Deployment.txt: MACH_O_TYPE = mh_execute).
  if (k ~ /^(CODESIGNING_FOLDER_PATH|CODE_SIGNING_ALLOWED|CODE_SIGNING_REQUIRED|DWARF_DSYM_FILE_NAME|ENTITLEMENTS_REQUIRED|EXECUTABLE_EXTENSION|EXECUTABLE_NAME|EXECUTABLE_PATH|EXECUTABLE_PREFIX|EXECUTABLE_SUFFIX|FULL_PRODUCT_NAME|GENERATE_PKGINFO_FILE|HEADERMAP_USES_VFS|INSTALL_DIR|INSTALL_PATH|MACH_O_TYPE|METAL_LIBRARY_OUTPUT_DIR|PACKAGE_TYPE|PRIVATE_HEADERS_FOLDER_PATH|PRODUCT_TYPE|PUBLIC_HEADERS_FOLDER_PATH|REZ_EXECUTABLE|STRIP_STYLE|SWIFT_COMPILE_FOR_STATIC_LINKING|XPCSERVICES_FOLDER_PATH|CLANG_ENABLE_MODULE_DEBUGGING)$/) return "product type"
  # Another setting or the project: the projects developmentRegion (iTerm2s English), DEVELOPMENT_TEAM.
  if (k ~ /^(DEVELOPMENT_LANGUAGE|_DEVELOPMENT_TEAM_IS_EMPTY)$/) return "derived"
  # INFOPLIST_FILE, under SRCROOT: empty here, @PROJECT@/ColorPicker/Info.plist in colorpicker-3.2.9s golden.
  if (k == "PRODUCT_SETTINGS_PATH") return "derived"
  # The architectures: ARCHS_STANDARD by the deployment target, and ARCHS filtered by VALID_ARCHS, are rules in
  # settings.c; what Xcode derives from them, and the names it makes per architecture, are left out.
  if (k == "ARCHS_STANDARD") return "rule"
  if (k ~ /^(ARCHS_BASE|__ARCHS__|ONLY_ARCH)$/ || k ~ /_normal_arm64$/) return "arch"
  # Rules in settings.c, standing above the levels: the default search paths before the levels value, and an
  # empty GCC_VERSION meaning the default compiler.
  if (k ~ /^(HEADER_SEARCH_PATHS|FRAMEWORK_SEARCH_PATHS|LIBRARY_SEARCH_PATHS|GCC_VERSION)$/) return "rule"
  # IS_UNOPTIMIZED_BUILD by GCC_OPTIMIZATION_LEVEL, a rule in settings.c (settings-flipped prints YES at 0).
  if (k == "IS_UNOPTIMIZED_BUILD") return "rule"
  if (k in builtin) return "builtin"
  return ""
}
# Values not found by the turning back: each must expand to the golden value.
function formulas() {
  formula["PRODUCT_MODULE_NAME"] = "$(PRODUCT_NAME:c99extidentifier)"
  formula["LLVM_TARGET_TRIPLE_OS_VERSION"] = "$(SWIFT_PLATFORM_TARGET_PREFIX)$(MACOSX_DEPLOYMENT_TARGET)"
  formula["LLVM_TARGET_TRIPLE_OS_VERSION_NO"] = "$(SWIFT_PLATFORM_TARGET_PREFIX)$(MACOSX_DEPLOYMENT_TARGET)"
  formula["VERSION_INFO_STRING"] = "\"@(#)PROGRAM:$(PRODUCT_NAME)  PROJECT:$(PROJECT_NAME)-$(CURRENT_PROJECT_VERSION)\""
}
# A formula expanded over the golden values; :c99extidentifier is the only operator one uses.
function expand(f,   out, i, j, ref, op, v) {
  out = ""
  while ((i = index(f, "$(")) > 0) {
    out = out substr(f, 1, i - 1)
    f = substr(f, i + 2)
    j = index(f, ")")
    ref = substr(f, 1, j - 1)
    f = substr(f, j + 1)
    op = ""
    if (index(ref, ":")) { op = substr(ref, index(ref, ":") + 1); ref = substr(ref, 1, index(ref, ":") - 1) }
    v = (ref in val) ? val[ref] : ""
    if (op == "c99extidentifier") gsub(/[^A-Za-z0-9_]/, "_", v)
    else if (op != "") die("formula operator " op)
    out = out v
  }
  return out f
}
function turn_back(v,   out, i, n, c, best, bl, a, al, nx) {
  # Built-ins values, at a boundary.
  out = ""; n = length(v); i = 1
  while (i <= n) {
    c = substr(v, i, 1)
    best = ""; bl = 0
    if (i == 1 || substr(v, i - 1, 1) ~ /[ "]/)
      for (a = 1; a <= nanchor; a++) {
        al = length(val[anchor[a]])
        if (al > bl && al > 0 && substr(v, i, al) == val[anchor[a]]) {
          nx = substr(v, i + al, 1)
          if (nx == "" || nx ~ /[\/ "]/) { best = anchor[a]; bl = al }
        }
      }
    if (bl) { out = out "$(" best ")"; i += bl; continue }
    out = out c; i++
  }
  return words(out)
}
function words(v,   out, i, n, w, wl, k, prev, nx, hit) {
  out = ""; n = length(v); i = 1
  while (i <= n) {
    hit = 0
    if (substr(v, i, 2) == "$(") { k = index(substr(v, i), ")"); out = out substr(v, i, k); i += k; continue }
    prev = i > 1 ? substr(v, i - 1, 1) : ""
    if (prev == "" || !alnum(prev))
      for (w = 1; w <= nword && !hit; w++) {
        wl = length(val[word[w]])
        nx = substr(v, i + wl, 1)
        if (wl && substr(v, i, wl) == val[word[w]] && (nx == "" || !alnum(nx))) {
          out = out "$(" word[w] ")"; i += wl; hit = 1
        }
      }
    if (!hit) { out = out substr(v, i, 1); i++ }
  }
  return out
}
# A property-list scalar as Xcode writes one: a quoted string unescaped, or a bare word, a /* comment */ dropped.
function pv(v,   out, i, c) {
  if (substr(v, 1, 1) != "\"") { sub(/ \/\*.*/, "", v); return v }
  out = ""
  for (i = 2; i <= length(v); i++) {
    c = substr(v, i, 1)
    if (c == "\"") return out
    if (c == "\\") { i++; c = substr(v, i, 1); if (c == "n") c = "\n"; else if (c == "t") c = "\t" }
    out = out c
  }
  die("an unterminated string: " v)
}
# The value of KEY in a one-line object, {isa = PBXFileReference; ... path = "a b"; ...}.
function field(l, key,   s) {
  if (!match(l, "[{ ]" key " = ")) return ""
  s = substr(l, RSTART + RLENGTH)
  if (substr(s, 1, 1) != "\"") sub(/;.*/, "", s)
  return pv(s)
}
function obj_field(fx, id, k, v) {
  if (k ~ /^(isa|name|productType|buildConfigurationList|baseConfigurationReference|path)$/) of[fx, id, k] = v
}
function bs_set(fx, id, k, v,   n) {
  n = pv(k); sub(/\[.*/, "", n)
  if (n !~ /^[A-Za-z_][A-Za-z0-9_]*$/) die(fx ": a build setting key " k)
  if (index(pv(k), "[")) bsc[fx, id, n] = 1
  else { if ((fx, id, n) in bsv) die(fx ": " n " twice in " id); bsv[fx, id, n] = v }
}
# The objects of the project.pbxproj of FX, as Xcode writes one (tab-indented, one object or one key per line); a line
# of another shape fails the run.
function read_pbx(fx, path,   l, id, mode, arr, acc, x, k, rest) {
  id = ""; mode = ""; arr = ""
  while ((getline l < path) > 0) {
    if (id == "") {
      if (l !~ /^\t\t[0-9A-Fa-f]+ (\/\*.*\*\/ )?= \{/) continue
      id = l; sub(/^\t\t/, "", id); sub(/ .*/, "", id); objs[fx] = objs[fx] " " id
      if (l ~ /\};$/) {
        obj_field(fx, id, "isa", field(l, "isa")); obj_field(fx, id, "path", field(l, "path"))
        obj_field(fx, id, "name", field(l, "name")); id = ""
      }
      continue
    }
    if (l == "\t\t};") { id = ""; continue }
    if (mode == "bs") {
      if (arr != "") {
        if (l == "\t\t\t\t);") { bs_set(fx, id, arr, acc); arr = ""; continue }
        x = l; sub(/^\t+/, "", x); sub(/,$/, "", x); acc = acc (acc == "" ? "" : " ") pv(x); continue
      }
      if (l == "\t\t\t};") { mode = ""; continue }
      if (l !~ /^\t\t\t\t[^\t]/ || !index(l, " = ")) die(path ": a buildSettings line " l)
      x = l; sub(/^\t+/, "", x); k = x; sub(/ = .*/, "", k); rest = substr(x, length(k) + 4)
      if (rest == "(") { arr = k; acc = ""; continue }
      if (rest !~ /;$/) die(path ": a buildSettings line " l)
      sub(/;$/, "", rest); bs_set(fx, id, k, pv(rest)); continue
    }
    if (mode == "list") {
      if (l == "\t\t\t);") { mode = ""; continue }
      x = l; sub(/^\t+/, "", x); sub(/[ ,].*/, "", x); of[fx, id, listkey] = of[fx, id, listkey] " " x; continue
    }
    if (l == "\t\t\tbuildSettings = {") { mode = "bs"; continue }
    if (l ~ /^\t\t\t(buildConfigurations|targets) = \($/) { listkey = l; sub(/^\t+/, "", listkey); sub(/ .*/, "", listkey); mode = "list"; continue }
    if (l ~ /^\t\t\t[A-Za-z]+ = .*;$/) { x = l; sub(/^\t+/, "", x); k = x; sub(/ = .*/, "", k); rest = substr(x, length(k) + 4); sub(/;$/, "", rest); obj_field(fx, id, k, pv(rest)) }
  }
  close(path)
  if (!(fx in objs)) die(path ": no objects")
}
# An .xcconfig, and what it includes, into level LV: xv (the last unconditional value), xc (a conditional one).
function read_xc(path, lv, optional, depth,   l, rc, x, k, v, dir) {
  if (depth > 16) die(path ": includes nest deeper than 16")
  rc = (getline l < path)
  if (rc < 0) { if (optional) return; die("cannot read " path) }
  dir = path; sub(/\/[^\/]*$/, "", dir)
  while (rc > 0) {
    x = l; sub(/\/\/.*/, "", x); sub(/^[ \t]+/, "", x); sub(/[ \t]+$/, "", x)
    if (x ~ /^#include\??[ \t]*"/) {
      v = x; sub(/^#include\??[ \t]*"/, "", v); sub(/".*/, "", v)
      read_xc(dir "/" v, lv, x ~ /^#include\?/, depth + 1)
    }
    if (x ~ /^[A-Za-z_][A-Za-z0-9_]*[ \t]*(\[[^]]*\][ \t]*)*=/) {
      k = x; sub(/[^A-Za-z0-9_].*/, "", k); v = x; sub(/^[^=]*=[ \t]*/, "", v)
      if (x ~ /^[A-Za-z_][A-Za-z0-9_]*[ \t]*\[/) xc[lv, k] = 1
      else xv[lv, k] = v
    }
    rc = (getline l < path)
  }
  close(path)
}
function replace_all(s, from, to,   out, i) {
  out = ""
  while ((i = index(s, from)) > 0) { out = out substr(s, 1, i - 1) to; s = substr(s, i + length(from)) }
  return out s
}
# The configuration named C in the buildConfigurationList of object ID.
function config_of(fx, id, c, g,   ids, n, j, found) {
  n = split(of[fx, pv(of[fx, id, "buildConfigurationList"]), "buildConfigurations"], ids, " ")
  found = ""
  for (j = 1; j <= n; j++) if (of[fx, ids[j], "name"] == c) { if (found != "") die(g ": two configurations " c); found = ids[j] }
  if (found == "") die(g ": no configuration " c " for " of[fx, id, "isa"] " " id)
  return found
}
# The .xcconfig configuration CID bases itself on, if any, read into level LV.
function base_xc(fx, cid, lv, g,   br, f) {
  br = pv(of[fx, cid, "baseConfigurationReference"])
  if (br == "") return
  f = of[fx, br, "path"]; if (f == "") f = of[fx, br, "name"]
  sub(/.*\//, "", f)
  if (!((fx, f) in xcpath)) die(g ": its configuration is based on " f ", which " fx " does not hold")
  read_xc(xcpath[fx, f], lv, 0, 0)
}
# Per golden (a target and configuration), its product type, and per CATALOG.txt name what it shows of the
# default for that type: valued[P, NAME] and empty[P, NAME], each the first golden showing it (see the usage).
function evidence(   ns, sl, i, j, L, x, fx, path, base, T, C, gi, l, k, tid, pid, ids, nid, P, n, lv, nl, vals, c, ok) {
  ns = split(ENVIRON["SEEN"], sl, "\n")
  for (i = 1; i <= ns; i++) if (substr(sl[i], 1, 2) == "X ") {
    fx = sl[i]; sub(/^X /, "", fx); path = fx; sub(/ .*/, "", fx); sub(/^[^ ]* /, "", path)
    base = path; sub(/.*\//, "", base)
    if ((fx, base) in xcpath) die(fx ": two .xcconfig files named " base)
    xcpath[fx, base] = path
  }
  for (i = 1; i <= ns; i++) {
    if (substr(sl[i], 1, 2) != "G ") continue
    fx = sl[i]; sub(/^G /, "", fx); path = fx; sub(/ .*/, "", fx); sub(/^[^ ]* /, "", path)
    if (!(fx in objs)) { x = path; sub(/\/[^\/]*$/, "", x); read_pbx(fx, x "/project.xcodeproj/project.pbxproj") }
    base = path; sub(/.*\//, "", base); sub(/^golden\.settings\./, "", base); sub(/\.txt$/, "", base)
    C = base; sub(/.*\./, "", C); T = substr(base, 1, length(base) - length(C) - 1)
    gi = ++ngolden; gname[gi] = fx " " T " " C
    while ((getline l < path) > 0) { k = l; sub(/ = .*/, "", k); gp[gi, k] = substr(l, length(k) + 4) }
    close(path)
    P = gp[gi, "PRODUCT_TYPE"]
    if (P == "") die(path ": no PRODUCT_TYPE")
    types[P] = 1
    tid = pid = ""
    nid = split(objs[fx], ids, " ")
    for (j = 1; j <= nid; j++) {
      x = of[fx, ids[j], "isa"]
      if (x ~ /^PBX(Native|Aggregate|Legacy)Target$/ && of[fx, ids[j], "name"] == T) {
        if (tid != "") die(path ": two targets named " T)
        tid = ids[j]
      }
      if (x == "PBXProject") pid = ids[j]
    }
    if (tid == "" || pid == "") die(path ": no target " T ", or no project, in " fx "/project.xcodeproj/project.pbxproj")
    if (of[fx, tid, "productType"] != P) die(path ": PRODUCT_TYPE " P ", but target " T " is a " of[fx, tid, "productType"])
    lv[1] = config_of(fx, tid, C, path); lv[3] = config_of(fx, pid, C, path)
    lv[2] = "x" gi "t"; lv[4] = "x" gi "p"
    base_xc(fx, lv[1], lv[2], path); base_xc(fx, lv[3], lv[4], path)
    for (j = 1; j <= ncat; j++) {
      n = catorder[j]; nl = 0; ok = 1
      for (L = 1; L <= 4; L++) {
        if (L % 2) { if ((fx, lv[L], n) in bsc) ok = 0; else if ((fx, lv[L], n) in bsv) vals[++nl] = bsv[fx, lv[L], n] }
        else { if ((lv[L], n) in xc) ok = 0; else if ((lv[L], n) in xv) vals[++nl] = xv[lv[L], n] }
      }
      if (!ok) continue
      if (nl == 0 && (n in typedn)) typed_evidence(P, n, gi, path)
      if (nl == 0) c = ""
      else {
        c = ""
        for (L = nl; L >= 1 && ok; L--) {
          if (!index(vals[L], "$(inherited)") && !index(vals[L], "${inherited}")) ok = 0
          else c = replace_all(replace_all(vals[L], "$(inherited)", c), "${inherited}", c)
        }
        if (!ok) continue
        if (c ~ /\$[({]/) { uncomparable[n] = gname[gi]; continue }
      }
      if (c == gp[gi, n]) { if (!((P, n) in empty)) empty[P, n] = gname[gi] }
      else if (!((P, n) in valued)) valued[P, n] = gname[gi]
    }
  }
}
# FORMULA expanded over the own values of golden GI, $(inherited) empty.
function expand_g(f, gi,   out, i, j, ref) {
  out = ""
  while ((i = index(f, "$(")) > 0) {
    out = out substr(f, 1, i - 1); f = substr(f, i + 2); j = index(f, ")")
    ref = substr(f, 1, j - 1); f = substr(f, j + 1)
    if (index(ref, ":") || index(ref, "$")) die("typed formula reference " ref)
    out = out (ref == "inherited" ? "" : gp[gi, ref])
  }
  return out f
}
# A typed name N in golden GI of type P, no level assigning it: the default it shows, its paths turned back as the
# table values are (which must expand to it again), less the $(BUILT_PRODUCTS_DIR) of the search-path rule and space before it; every golden of P
# showing it must agree, or it stays refused (tconf).
function typed_evidence(P, n, gi, path,   v, pre, d) {
  v = gp[gi, n]
  if (n in srule) {
    pre = gp[gi, "BUILT_PRODUCTS_DIR"] " "
    if (substr(v, 1, length(pre)) != pre) die(path ": " n " = " v " does not begin with the rule prefix " pre)
    v = substr(v, length(pre) + 1)
  }
  if (index(v, "$")) die(path ": " n " = " v ", a $ in the golden value")
  if (!((P, n) in tval)) { tval[P, n] = v; tgold[P, n] = gname[gi]; tgi[P, n] = gi; tpath[P, n] = path }
  else if (tval[P, n] != v && !((P, n) in tconf)) tconf[P, n] = gname[gi]
}
# The value typed_evidence recorded for P and N, its paths turned back (once the table is read, at the END).
function typed_value(P, n,   v, d) {
  v = tval[P, n]
  if (v !~ /@/) return v
  d = turn_back(v)
  if (expand_g(d, tgi[P, n]) != v) die(tpath[P, n] ": " n " = " v " turned back is " d ", which is " expand_g(d, tgi[P, n]))
  if (d ~ /@(PROJECT|BUILD|SDK|DEVELOPER)@/) die(tpath[P, n] ": " n " = " d " still holds a capture path")
  return d
}
function cstr(s) { gsub(/\\/, "\\\\", s); gsub(/"/, "\\\"", s); return "\"" s "\"" }
BEGIN {
  while ((getline l < tools) > 0) if (l ~ /^Xcode /) xline = l
  if (!match(xline, /VERSION=[0-9]+(\.[0-9]+)*/)) die("TOOLS names no Xcode VERSION")
  version = substr(xline, RSTART + 8, RLENGTH - 8)
  build = xline; sub(/.*BUILD=/, "", build); sub(/ .*/, "", build)
  era = version; sub(/\..*/, "", era)
  while ((getline l < catalog) > 0) { cat[l] = 1; catorder[++ncat] = l }
  # Typed: names whose default Xcode gives by product type and a compile or the settings golden shows (see the usage).
  split("ENABLE_TESTING_SEARCH_PATHS GCC_DYNAMIC_NO_PIC GCC_INLINES_ARE_PRIVATE_EXTERN GCC_SYMBOLS_PRIVATE_EXTERN LIBRARY_SEARCH_PATHS SKIP_INSTALL SYSTEM_FRAMEWORK_SEARCH_PATHS", tl0, " ")
  for (i in tl0) typedn[tl0[i]] = 1
  srule["LIBRARY_SEARCH_PATHS"] = 1
  evidence()
  split("PROJECT_DIR SRCROOT SOURCE_ROOT PROJECT_NAME PROJECT_FILE_PATH TARGET_NAME TARGETNAME PRODUCT_NAME CONFIGURATION PLATFORM_NAME CURRENT_ARCH ARCHS SDKROOT SDK_DIR SYMROOT OBJROOT BUILT_PRODUCTS_DIR CONFIGURATION_BUILD_DIR TARGET_BUILD_DIR PROJECT_TEMP_DIR TARGET_TEMP_DIR DERIVED_FILE_DIR DERIVED_FILES_DIR DEVELOPER_DIR", b, " ")
  for (i in b) builtin[b[i]] = 1
  # Ties between built-ins of one value go to the first: SYMROOT and OBJROOT are both --build-dir, so the choice
  # cannot change a value.
  nanchor = split("TARGET_TEMP_DIR DERIVED_FILE_DIR PROJECT_TEMP_DIR BUILT_PRODUCTS_DIR SYMROOT PROJECT_FILE_PATH PROJECT_DIR SDKROOT DEVELOPER_DIR", anchor, " ")
  nword = split("PRODUCT_NAME CONFIGURATION PROJECT_NAME CURRENT_ARCH", word, " ")
  formulas()
  # The built-ins settings.c expands: builtin(r, L_BUILTIN, "NAME", "FORMULA", 0, ...).
  while ((getline l < settings_c) > 0)
    if (l ~ /builtin\(r, L_BUILTIN, "[A-Z_]+", "[^"]*", 0,/) {
      sub(/.*builtin\(r, L_BUILTIN, "/, "", l); bn = l; sub(/".*/, "", bn)
      sub(/^[A-Z_]+", "/, "", l); sub(/".*/, "", l); bform[bn] = l
    }
  nbf = split("ARCHS BUILT_PRODUCTS_DIR CONFIGURATION_BUILD_DIR DERIVED_FILES_DIR DERIVED_FILE_DIR PROJECT_TEMP_DIR SDK_DIR SOURCE_ROOT SRCROOT TARGETNAME TARGET_BUILD_DIR TARGET_TEMP_DIR", bfn, " ")
  for (i = 1; i <= nbf; i++) if (!(bfn[i] in bform)) die(settings_c ": no built-in formula read for " bfn[i])
  for (k in bform) { m = 0; for (i = 1; i <= nbf; i++) if (bfn[i] == k) m = 1; if (!m) die(settings_c ": a built-in formula for " k ", which this script does not expect") }
  # Rules of settings.c: each has a value of its own, read over the levels.
  split("ARCHS_STANDARD FRAMEWORK_SEARCH_PATHS GCC_VERSION HEADER_SEARCH_PATHS IS_UNOPTIMIZED_BUILD LIBRARY_SEARCH_PATHS", rl, " ")
  for (i in rl) rule[rl[i]] = 1
  # Named in the directory formulas of Xcode, empty or absent on macOS (see the usage).
  chain["EFFECTIVE_PLATFORM_NAME"] = "the CONFIGURATION_BUILD_DIR of Xcode, empty on macOS"
  chain["TARGET_BUILD_SUBPATH"] = "the TARGET_BUILD_DIR of Xcode, empty on macOS"
}
# The names FORMULA refers to, into the array R (by name), one level.
function refs(f, r,   i, j, ref) {
  while ((i = index(f, "$(")) > 0) {
    f = substr(f, i + 2); j = index(f, ")"); ref = substr(f, 1, j - 1); f = substr(f, j + 1)
    sub(/:.*/, "", ref); r[ref] = 1
  }
}
# Does D refer to N, through any number of formulas?
function reaches(d, n,   r, k, seen, todo, m, x) {
  delete seen; m = 0; todo[++m] = d; seen[d] = 1
  while (m > 0) {
    x = todo[m--]
    delete r
    if (x in comp) refs(comp[x], r)
    for (k in r) { if (k == n) return 1; if (!(k in seen)) { seen[k] = 1; todo[++m] = k } }
  }
  return 0
}
function literal(f) { gsub(/\$\([^)]*\)/, " ", f); return f }
function boundary_prefix(v, w,   i, nx, pc) {
  for (i = index(w, v); i > 0; ) {
    pc = i > 1 ? substr(w, i - 1, 1) : ""
    nx = substr(w, i + length(v), 1)
    if ((pc == "" || pc == " " || pc == "\"") && (nx == "" || nx ~ /[\/ "]/)) return 1
    if (!index(substr(w, i + 1), v)) return 0
    i = i + index(substr(w, i + 1), v)
  }
  return 0
}
function has_word(v, w,   i, pc, nx) {
  for (i = index(w, v); i > 0; ) {
    pc = i > 1 ? substr(w, i - 1, 1) : ""
    nx = substr(w, i + length(v), 1)
    if ((pc == "" || !alnum(pc)) && (nx == "" || !alnum(nx))) return 1
    if (!index(substr(w, i + 1), v)) return 0
    i = i + index(substr(w, i + 1), v)
  }
  return 0
}
{
  k = $0; sub(/ = .*/, "", k)
  v = substr($0, length(k) + 4)
  if (index($0, " = ") != length(k) + 1) die(golden ":" NR ": not NAME = value")
  val[k] = v; order[++n] = k
}
END {
  if (failed) exit 1
  print "/* The defaults of Xcode " version " (" build "), era " era ": generated by scripts/xcode-defaults.sh from"
  print " * tests/xcode/fixtures/" golden "; do not edit. Sorted bytewise by name. */"
  print "#define XD_ERA_" era " \"" era "\""
  print "static const XdEntry kDefaults" era "[] = {"
  for (i = 1; i <= n; i++) {
    k = order[i]; v = val[k]
    if (i > 1 && !(order[i - 1] < k)) die(golden ": " k " is out of bytewise order")
    if (leave_out(k, v) != "") continue
    if (!(k in cat)) die(k ": not in CATALOG.txt")
    if (v == "") f = ""
    else if (k in formula) {
      if (expand(formula[k]) != v) die(k ": the formula " formula[k] " is " expand(formula[k]) ", not the golden " v)
      f = formula[k]
    } else {
      if (index(v, "$")) die(k ": a $ in the golden value " v)
      f = turn_back(v)
      if (expand(f) != v) die(k ": " f " is " expand(f) ", not the golden " v)
    }
    if (f ~ /@(PROJECT|BUILD|SDK|DEVELOPER)@/) die(k ": " f " still holds a capture path")
    print "    {" cstr(k) ", " cstr(f) "},"
    comp[k] = f
    row[k] = 1
  }
  print "};"
  for (i = 2; i <= ncat; i++) if (!(catorder[i - 1] < catorder[i])) die("CATALOG.txt: " catorder[i] " is out of bytewise order")
  nt = 0
  for (P in types) tl[++nt] = P
  for (i = 2; i <= nt; i++) for (j = i; j > 1 && tl[j - 1] > tl[j]; j--) { t = tl[j]; tl[j] = tl[j - 1]; tl[j - 1] = t }
  for (ti = 1; ti <= nt; ti++) {
    P = tl[ti]; sfx[P] = P; sub(/^com\.apple\.product-type\./, "", sfx[P]); gsub(/[^A-Za-z0-9]/, "_", sfx[P])
    print "/* Refused for a " P ": \"set\", a golden of one shows a value Xcode gives it (the first such named);"
    print " * \"unseen\", none shows its default. */"
    print "static const XdEntry kRefused" era "_" sfx[P] "[] = {"
    cnt = 0
    for (i = 1; i <= ncat; i++) {
      k = catorder[i]
      if ((k in row) || (k in builtin) || (k in rule)) continue
      if ((P, k) in tval && !((P, k) in tconf)) continue
      if ((P, k) in valued) { print "    {" cstr(k) ", \"set\"},  /* " valued[P, k] " */"; refused[P, k] = 1; cnt++ }
      else if (!((P, k) in empty)) { print "    {" cstr(k) ", \"unseen\"},"; refused[P, k] = 1; cnt++ }
    }
    if (!cnt) die(P ": no name refused, so an empty C array")
    print "};"
    ntyped[P] = 0
    for (i = 1; i <= ncat; i++) {
      k = catorder[i]
      if (!((P, k) in tval) || ((P, k) in tconf)) continue
      if ((k in row) ? tval[P, k] == val[k] : tval[P, k] == "") continue
      if (!ntyped[P]) {
        print "/* The defaults of Xcode for a " P " where the table differs or has none, as every golden of one shows them"
        print " * (the first named); for a search path, the value below its rule. */"
        print "static const XdEntry kTyped" era "_" sfx[P] "[] = {"
      }
      print "    {" cstr(k) ", " cstr(typed_value(P, k)) "},  /* " tgold[P, k] " */"
      ntyped[P]++
    }
    if (ntyped[P]) print "};"
  }
  for (k in typedn) if (!(k in cat)) die(k ": typed, but not in CATALOG.txt")
  print "static const XdType kTypes" era "[] = {"
  for (ti = 1; ti <= nt; ti++)
    print "    {" cstr(tl[ti]) ", kRefused" era "_" sfx[tl[ti]] ", sizeof kRefused" era "_" sfx[tl[ti]] " / sizeof *kRefused" era "_" sfx[tl[ti]] ", " (ntyped[tl[ti]] ? "kTyped" era "_" sfx[tl[ti]] ", sizeof kTyped" era "_" sfx[tl[ti]] " / sizeof *kTyped" era "_" sfx[tl[ti]] : "NULL, 0") "},"
  print "};"
  if (!("com.apple.product-type.library.static" in types)) die("no static library golden, the table" "s own type")
  for (k in row) { delete r; refs(comp[k], r); for (x in r) if (("com.apple.product-type.library.static", x) in refused) die(k ": its value " comp[k] " refers to " x ", which is refused for a static library") }
  for (k in bform) comp[k] = bform[k]
  for (i = 1; i <= n; i++) {
    c = order[i]
    if (!(c in comp) || c ~ /^(SYMROOT|OBJROOT|SDKROOT|DEVELOPER_DIR)$/ || val[c] == "") continue
    for (j = 1; j <= n && !(c in chain); j++) {
      d = order[j]
      if (d == c || !(d in comp) || reaches(d, c)) continue
      if (val[c] ~ /^[\/@]/ && boundary_prefix(val[c], val[d])) chain[c] = d
      else if (val[c] ~ /^[A-Za-z0-9_]+$/ && index(comp[d], "$(") && has_word(val[c], literal(comp[d]))) chain[c] = d
    }
  }
  print "static const char *const kChain" era "[] = {"
  nc = 0
  for (k in chain) cs[++nc] = k
  for (i = 2; i <= nc; i++) for (j = i; j > 1 && cs[j - 1] > cs[j]; j--) { t = cs[j]; cs[j] = cs[j - 1]; cs[j - 1] = t }
  for (i = 1; i <= nc; i++) print "    " cstr(cs[i]) ",  /* in " chain[cs[i]] " */"
  print "};"
}' "$G"
