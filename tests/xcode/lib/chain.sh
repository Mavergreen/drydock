# platform: host-agnostic
# Sourced. chain_project TEMPLATE DEPTH PATH DEST: writes DEST/project.xcodeproj/project.pbxproj, the project
# TEMPLATE (a fixture's project.pbxproj with one file, E1E1E1E10000000000000001, a.c) with its groups replaced by
# a chain: the main group E1E1E1E10000000000000061 holding group 0, group I holding group I+1, the last holding the
# file. Group I is C0C0C0C0 and I in 16 hex digits; each has path PATH, or none where PATH is empty. Generated at
# test time, as a deep chain is megabytes.
# limit SECONDS CMD...: CMD, killed by SIGALRM (status 142) past SECONDS, so a hang fails rather than stalls.
chain_project() {
  mkdir -p "$4/project.xcodeproj" || return 1
  awk -v n="$2" -v path="$3" '
    function id(i) { return sprintf("C0C0C0C0%016X", i) }
    /Begin PBXGroup section/ {
      print; skip = 1
      print "\t\tE1E1E1E10000000000000061 = {isa = PBXGroup; children = (" id(0) "); sourceTree = \"<group>\";};"
      for (i = 0; i < n; i++) {
        kid = i + 1 < n ? id(i + 1) : "E1E1E1E10000000000000001"
        p = path == "" ? "" : "path = " path "; "
        printf "\t\t%s = {isa = PBXGroup; children = (%s); %ssourceTree = \"<group>\";};\n", id(i), kid, p
      }
      next
    }
    /End PBXGroup section/ { skip = 0 }
    !skip { print }' "$1" >"$4/project.xcodeproj/project.pbxproj"
}
limit() { perl -e 'alarm shift; exec @ARGV or exit 127' "$@"; }
