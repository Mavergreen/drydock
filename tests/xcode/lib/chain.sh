# platform: host-agnostic
# Sourced. chain_project TEMPLATE DEPTH PATHS DEST [FIRST [FILES]]: writes DEST/project.xcodeproj/project.pbxproj,
# the project TEMPLATE (a fixture's project.pbxproj with one file, E1E1E1E10000000000000001, a.c) with its groups
# replaced by a chain: the main group E1E1E1E10000000000000061 holding group 0, group I holding group I+1, the last
# holding the files. Group I is C0C0C0C0 and I in 16 hex digits; PATHS is a :-separated list group I takes word
# I mod its length of, a word empty for no path; FIRST, when given and not empty, is group 0's path instead. FILES
# (1 when not given) files are in the last group and the target's Sources phase: a.c, then F1F1F1F1 and J in 16 hex
# digits, fJ.c, for J from 1. Generated at test time, as a deep chain is megabytes.
# limit SECONDS CMD...: CMD, killed by SIGALRM (status 142) past SECONDS, so a hang fails rather than stalls.
chain_project() {
  mkdir -p "$4/project.xcodeproj" || return 1
  awk -v n="$2" -v paths="$3" -v first="${5:-}" -v files="${6:-1}" '
    function id(i) { return sprintf("C0C0C0C0%016X", i) }
    function fid(j) { return sprintf("F1F1F1F1%016X", j) }
    function bid(j) { return sprintf("B1B1B1B1%016X", j) }
    BEGIN { np = split(paths, word, ":"); if (np == 0) { np = 1; word[1] = "" } }
    /Begin PBXGroup section/ {
      print; skip = 1
      print "\t\tE1E1E1E10000000000000061 = {isa = PBXGroup; children = (" id(0) "); sourceTree = \"<group>\";};"
      last = "E1E1E1E10000000000000001"
      for (j = 1; j < files; j++) last = last ", " fid(j)
      for (i = 0; i < n; i++) {
        kid = i + 1 < n ? id(i + 1) : last
        w = i == 0 && first != "" ? first : word[i % np + 1]
        p = w == "" ? "" : "path = \"" w "\"; "
        printf "\t\t%s = {isa = PBXGroup; children = (%s); %ssourceTree = \"<group>\";};\n", id(i), kid, p
      }
      next
    }
    /End PBXGroup section/ { skip = 0 }
    /End PBXBuildFile section/ {
      for (j = 1; j < files; j++) printf "\t\t%s = {isa = PBXBuildFile; fileRef = %s;};\n", bid(j), fid(j)
    }
    /End PBXFileReference section/ {
      for (j = 1; j < files; j++)
        printf "\t\t%s = {isa = PBXFileReference; lastKnownFileType = sourcecode.c.c; path = f%d.c; %s};\n", fid(j), j,
          "sourceTree = \"<group>\";"
    }
    !skip { print }
    /a\.c in Sources \*\/,$/ { for (j = 1; j < files; j++) printf "\t\t\t\t%s,\n", bid(j) }' "$1" \
    >"$4/project.xcodeproj/project.pbxproj"
}
limit() { perl -e 'alarm shift; exec @ARGV or exit 127' "$@"; }
# comb_project TEMPLATE SPINE BRANCHES DEPTH DEST: as chain_project, but the chain is SPINE groups each with path x
# and sourceTree SOURCE_ROOT, the last holding a.c and BRANCHES branches, branch B a chain of DEPTH <group> groups
# C1C1C1C1, B and K in 8 hex digits each, path y, the last holding fB.c (F1F1F1F1, B in 16 hex digits, B from 1),
# in Sources too.
comb_project() {
  mkdir -p "$5/project.xcodeproj" || return 1
  awk -v n="$2" -v nb="$3" -v d="$4" '
    function id(i) { return sprintf("C0C0C0C0%016X", i) }
    function bg(b, k) { return sprintf("C1C1C1C1%08X%08X", b, k) }
    function fid(b) { return sprintf("F1F1F1F1%016X", b) }
    function bid(b) { return sprintf("B1B1B1B1%016X", b) }
    /Begin PBXGroup section/ {
      print; skip = 1
      print "\t\tE1E1E1E10000000000000061 = {isa = PBXGroup; children = (" id(0) "); sourceTree = \"<group>\";};"
      for (i = 0; i < n; i++) {
        kid = id(i + 1)
        if (i + 1 == n) { kid = "E1E1E1E10000000000000001"; for (b = 1; b <= nb; b++) kid = kid ", " bg(b, 0) }
        printf "\t\t%s = {isa = PBXGroup; children = (%s); path = x; sourceTree = SOURCE_ROOT;};\n", id(i), kid
      }
      for (b = 1; b <= nb; b++)
        for (k = 0; k < d; k++)
          printf "\t\t%s = {isa = PBXGroup; children = (%s); path = y; sourceTree = \"<group>\";};\n", bg(b, k),
            (k + 1 < d ? bg(b, k + 1) : fid(b))
      next
    }
    /End PBXGroup section/ { skip = 0 }
    /End PBXBuildFile section/ {
      for (b = 1; b <= nb; b++) printf "\t\t%s = {isa = PBXBuildFile; fileRef = %s;};\n", bid(b), fid(b)
    }
    /End PBXFileReference section/ {
      for (b = 1; b <= nb; b++)
        printf "\t\t%s = {isa = PBXFileReference; lastKnownFileType = sourcecode.c.c; path = f%d.c; %s};\n", fid(b), b,
          "sourceTree = \"<group>\";"
    }
    !skip { print }
    /a\.c in Sources \*\/,$/ { for (b = 1; b <= nb; b++) printf "\t\t\t\t%s,\n", bid(b) }' "$1" \
    >"$5/project.xcodeproj/project.pbxproj"
}
